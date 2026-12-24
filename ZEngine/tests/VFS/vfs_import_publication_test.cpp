#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/Registry/AssetRegistry.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSFileWatcher.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Core/VFS/VFSScanner.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Importers/GltfImporter.h>
#include <ZEngine/Importers/ImportCoordinator.h>
#include <gtest/gtest.h>
#include <array>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>
#include "../Misc/SaturatedBackgroundPool.h"

using ZEngine::Core::Memory::MemoryManager;
using ZEngine::Core::VFS::AssetRegistry;
using ZEngine::Core::VFS::MetaFileData;
using ZEngine::Core::VFS::VFSContext;
using ZEngine::Core::VFS::VFSContextTestAccess;
using ZEngine::Core::VFS::VFSPath;
using ZEngine::Core::VFS::VFSWatchDeferral;
using ZEngine::Core::VFS::WatchEventKind;

namespace ZEngine::Core::VFS
{
    // Keeps watcher ingress private in production while allowing this focused
    // regression test to model a native event delivered after publication end.
    struct VFSContextTestAccess
    {
        static void Configure(ZEngine::Core::VFS::VFSContext& context, const char* project_root, FileChangeListener listener, void* listener_context)
        {
            Helpers::secure_strcpy(context.m_project_root_native, sizeof(context.m_project_root_native), project_root);
            context.m_file_change_listener = listener;
            context.m_file_change_context  = listener_context;
        }

        static void Deliver(ZEngine::Core::VFS::VFSContext& context, const VFSWatchEvent& event)
        {
            context.HandleWatchEvent(event);
        }

        static VFSResult<ZEngine::Core::VFS::VFSPath> Resolve(ZEngine::Core::VFS::VFSContext& context, const char* native)
        {
            return context.ToRelativeVFSPath(native);
        }

        static void SetRegistry(ZEngine::Core::VFS::VFSContext& context, ZEngine::Core::VFS::AssetRegistry* registry)
        {
            context.m_registry = registry;
        }

        static void SetCoordinator(VFSContext& context, ZEngine::Importers::ImportCoordinator* coordinator)
        {
            context.m_coordinator = coordinator;
        }

        static void SetScanner(ZEngine::Core::VFS::VFSContext& context, ZEngine::Core::VFS::VFSScanner* scanner, ZEngine::Core::VFS::VFSDirectoryCache* cache)
        {
            context.m_scanner         = scanner;
            context.m_directory_cache = cache;
        }

        static bool RescanRequested(const ZEngine::Core::VFS::VFSContext& context)
        {
            return context.m_rescan_requested;
        }

        static void SetFileWatcher(VFSContext& context, VFSFileWatcher* watcher)
        {
            context.m_file_watcher = watcher;
        }

        static void SetPlatformWatcher(VFSContext& context, IVFSPlatformWatcher* watcher)
        {
            context.m_platform_watcher = watcher;
        }
    };
} // namespace ZEngine::Core::VFS

namespace
{
#if defined(_WIN32)
    constexpr const char* ProjectRootNative  = "C:\\project";
    constexpr const char* ArtifactPathNative = "C:\\project\\Assets\\Meshes\\robot.zemesh";
    constexpr const char* OtherPathNative    = "C:\\project\\Assets\\Meshes\\other.zemesh";
    constexpr const char* SiblingRootNative  = "C:\\project2\\Assets\\Meshes\\robot.zemesh";
    constexpr const char* CachePathNative    = "C:\\project\\.zodiacengine\\cache\\thumbnails\\preview.png";
#else
    constexpr const char* ProjectRootNative  = "/project";
    constexpr const char* ArtifactPathNative = "/project/Assets/Meshes/robot.zemesh";
    constexpr const char* OtherPathNative    = "/project/Assets/Meshes/other.zemesh";
    constexpr const char* SiblingRootNative  = "/project2/Assets/Meshes/robot.zemesh";
    constexpr const char* CachePathNative    = "/project/.zodiacengine/cache/thumbnails/preview.png";
#endif

    struct ListenerCounter
    {
        int                                Count    = 0;
        ZEngine::Core::VFS::VFSPath        LastPath = {};
        ZEngine::Core::VFS::WatchEventKind LastKind = {};
    };

    void CountEvent(void* context, const ZEngine::Core::VFS::VFSPath& path, ZEngine::Core::VFS::WatchEventKind kind)
    {
        auto& listener = *static_cast<ListenerCounter*>(context);
        ++listener.Count;
        listener.LastPath = path;
        listener.LastKind = kind;
    }

    ZEngine::Core::VFS::VFSWatchEvent MakeEvent(const char* path)
    {
        ZEngine::Core::VFS::VFSWatchEvent event{};
        ZEngine::Helpers::secure_strcpy(event.Path, sizeof(event.Path), path);
        event.Kind                  = ZEngine::Core::VFS::WatchEventKind::Modified;
        event.ObservedAtNanoseconds = ZEngine::Core::VFS::VFSWatchTimestampNowNanoseconds();
        return event;
    }

    class QueuedPlatformWatcher final : public ZEngine::Core::VFS::IVFSPlatformWatcher
    {
    public:
        ZEngine::Core::VFS::WatchHandle AddWatch(const char*, bool) override
        {
            return 1;
        }
        void RemoveWatch(ZEngine::Core::VFS::WatchHandle) override {}
        void StartThread() override {}
        void StopThread() override {}
        void Poll(ZEngine::Core::VFS::RawEventCallback callback, void* context) override
        {
            for (const auto& event : Events)
            {
                callback(context, event);
            }
            Events.clear();
        }
        std::vector<ZEngine::Core::VFS::VFSWatchEvent> Events = {};
    };
} // namespace

TEST(VFSScanAdmissionTest, RetriesSaturatedRootOnTickWithoutLosingTheRequest)
{
    MemoryManager memory{};
    memory.Initialize(ZGiga(1), {});
    ZEngine::Core::VFS::VFSContext context{};
    context.Initialize(&memory.MainArena);
    ZEngine::Core::VFS::VFSMemoryBackend backend{};
    backend.Initialize(&memory.MainArena);
    ASSERT_TRUE(context.Mount(&backend, ZEngine::Core::VFS::VFSPath::Root(), 0).Succeeded());
    ZEngine::Core::VFS::VFSDirectoryCache cache{};
    cache.Initialize(&memory.MainArena);
    ZEngine::Core::VFS::VFSScanner scanner{};
    scanner.Initialize(&memory.MainArena);
    std::atomic<bool> complete = false;
    scanner.SetOnScanComplete(&complete, +[](void* ctx, ZEngine::Core::VFS::ScanStats) { static_cast<std::atomic<bool>*>(ctx)->store(true); });
    ZEngine::Core::VFS::VFSContextTestAccess::SetScanner(context, &scanner, &cache);
    SaturatedBackgroundPool background{};
    ASSERT_TRUE(background.Fill());
    context.ScanProject();
    EXPECT_TRUE(ZEngine::Core::VFS::VFSContextTestAccess::RescanRequested(context));
    EXPECT_FALSE(scanner.IsScanning());
    context.Tick();
    EXPECT_TRUE(ZEngine::Core::VFS::VFSContextTestAccess::RescanRequested(context));
    EXPECT_FALSE(complete.load());
    background.Release();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (ZEngine::Core::VFS::VFSContextTestAccess::RescanRequested(context) && std::chrono::steady_clock::now() < deadline)
    {
        context.Tick();
        std::this_thread::yield();
    }
    EXPECT_FALSE(ZEngine::Core::VFS::VFSContextTestAccess::RescanRequested(context));
    while (!complete.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    EXPECT_TRUE(complete.load());
    scanner.Cancel();
    while (scanner.IsScanning())
        std::this_thread::yield();
    context.ShutdownWatcher();
}

TEST(VFSImportPublicationTest, SuppressesArtifactEventDeliveredAfterPublicationEnds)
{
    MemoryManager manager;

    manager.Initialize(ZMega(2), {});
    {
        ZEngine::Core::VFS::VFSContext context;
        ListenerCounter                listener;

        context.Initialize(&manager.MainArena);
        ZEngine::Core::VFS::VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);

        const auto artifact = ZEngine::Core::VFS::VFSPath::Parse("/Assets/Meshes/robot.zemesh");
        ASSERT_TRUE(artifact.Succeeded());

        const ZEngine::Core::VFS::VFSImportPublication publication = context.BeginImportPublication();
        context.RecordImportPublicationArtifact(publication, artifact.Value());
        context.EndImportPublication(publication);

        // The raw event is observed after EndImportPublication. It must still be
        // absorbed by the publication grace period instead of notifying the import
        // coordinator through the generic file-change listener.
        ZEngine::Core::VFS::VFSContextTestAccess::Deliver(context, MakeEvent(ArtifactPathNative));
        EXPECT_EQ(listener.Count, 0);

        // The grace period only suppresses artifacts owned by this import. Other
        // project edits retain the normal watcher behavior.
        ZEngine::Core::VFS::VFSContextTestAccess::Deliver(context, MakeEvent(OtherPathNative));
        EXPECT_EQ(listener.Count, 1);
        EXPECT_EQ(listener.LastPath, ZEngine::Core::VFS::VFSPath::Parse("/Assets/Meshes/other.zemesh").Value());
    }

    manager.Shutdown();
}

TEST(VFSImportPublicationTest, SceneChangesNotifyListenersWithoutEnqueueingUnsupportedImports)
{
    constexpr size_t ArenaMegabytes = 16;
    MemoryManager    manager{};
    manager.Initialize(ZMega(ArenaMegabytes), {});
    {
        VFSContext      context{};
        ListenerCounter listener{};
        context.Initialize(&manager.MainArena);
        VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
        ZEngine::Importers::ImportCoordinator coordinator{};
        coordinator.Initialize(&manager.MainArena, &context, nullptr);
        ZEngine::Importers::GltfImporter gltf{};
        coordinator.RegisterImporter(&gltf);
        coordinator.EnableImportDenialAudit();
        VFSContextTestAccess::SetCoordinator(context, &coordinator);

#if defined(_WIN32)
        constexpr auto scene_path = "C:\\project\\Scenes\\Default.zescene";
        constexpr auto mesh_path  = "C:\\project\\Assets\\source.glb";
#else
        constexpr auto scene_path = "/project/Scenes/Default.zescene";
        constexpr auto mesh_path  = "/project/Assets/source.glb";
#endif
        VFSContextTestAccess::Deliver(context, MakeEvent(scene_path));
        EXPECT_EQ(listener.Count, 1);
        EXPECT_EQ(coordinator.DeniedImportCount(), 0u);
        VFSContextTestAccess::Deliver(context, MakeEvent(mesh_path));
        EXPECT_EQ(listener.Count, 2);
        EXPECT_EQ(coordinator.DeniedImportCount(), 1u);
        VFSContextTestAccess::SetCoordinator(context, nullptr);
    }
    manager.Shutdown();
}

TEST(VFSImportPublicationTest, NativeWatcherPathsPreserveProjectRootBoundary)
{
    ZEngine::Core::VFS::VFSContext context{};
    ZEngine::Core::VFS::VFSContextTestAccess::Configure(context, ProjectRootNative, nullptr, nullptr);

    const auto root = ZEngine::Core::VFS::VFSContextTestAccess::Resolve(context, ProjectRootNative);
    ASSERT_TRUE(root.Succeeded());
    EXPECT_EQ(root.Value(), ZEngine::Core::VFS::VFSPath::Root());

    const auto artifact = ZEngine::Core::VFS::VFSContextTestAccess::Resolve(context, ArtifactPathNative);
    ASSERT_TRUE(artifact.Succeeded());
    EXPECT_EQ(artifact.Value(), ZEngine::Core::VFS::VFSPath::Parse("/Assets/Meshes/robot.zemesh").Value());

    const auto sibling = ZEngine::Core::VFS::VFSContextTestAccess::Resolve(context, SiblingRootNative);
    ASSERT_TRUE(sibling.Succeeded());
    EXPECT_EQ(sibling.Value(), ZEngine::Core::VFS::VFSPath::Parse("/project2/Assets/Meshes/robot.zemesh").Value());
}

TEST(VFSImportPublicationTest, IgnoresEngineCacheWatcherEvents)
{
    MemoryManager                  manager{};
    ZEngine::Core::VFS::VFSContext context{};
    ListenerCounter                listener{};

    manager.Initialize(ZMega(2), {});
    context.Initialize(&manager.MainArena);
    ZEngine::Core::VFS::VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);

    const ZEngine::Core::VFS::WatchEventKind kinds[] = {ZEngine::Core::VFS::WatchEventKind::Created, ZEngine::Core::VFS::WatchEventKind::Modified, ZEngine::Core::VFS::WatchEventKind::Deleted, ZEngine::Core::VFS::WatchEventKind::Renamed};
    for (const ZEngine::Core::VFS::WatchEventKind kind : kinds)
    {
        auto event = MakeEvent(CachePathNative);
        event.Kind = kind;
        ZEngine::Core::VFS::VFSContextTestAccess::Deliver(context, event);
        event.IsDirectory = true;
        ZEngine::Core::VFS::VFSContextTestAccess::Deliver(context, event);
    }
    EXPECT_EQ(listener.Count, 0);

    char user_path[MAX_FILE_PATH_COUNT] = {};
    ZEngine::Core::VFS::VFSPath::Parse("/.zodiacengine-assets/preview.png").Value().ResolveNative(ProjectRootNative, user_path, sizeof(user_path));
    ZEngine::Core::VFS::VFSContextTestAccess::Deliver(context, MakeEvent(user_path));
    EXPECT_EQ(listener.Count, 1);

    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSImportPublicationTest, RenameIntoEngineCacheRemovesTheSourceAsset)
{
    MemoryManager manager{};
    manager.Initialize(ZMega(32), {});
    ZEngine::Core::VFS::AssetRegistry registry{};
    registry.Initialize(&manager.MainArena);
    const auto                       id = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    ZEngine::Core::VFS::MetaFileData meta{};
    meta.AssetUUID    = id;
    const auto source = ZEngine::Core::VFS::VFSPath::Parse("/Assets/Meshes/robot.zemesh").Value();
    ASSERT_TRUE(registry.Register(id, ZEngine::Managers::AssetType::MESH, source, meta).IsOk());
    ZEngine::Core::VFS::VFSContext context{};
    ListenerCounter                listener{};
    context.Initialize(&manager.MainArena);
    ZEngine::Core::VFS::VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
    ZEngine::Core::VFS::VFSContextTestAccess::SetRegistry(context, &registry);
    auto event = MakeEvent(CachePathNative);
    event.Kind = ZEngine::Core::VFS::WatchEventKind::Renamed;
    ZEngine::Helpers::secure_strcpy(event.OldPath, sizeof(event.OldPath), ArtifactPathNative);
    ZEngine::Core::VFS::VFSContextTestAccess::Deliver(context, event);

    EXPECT_EQ(registry.FindByUUID(id), nullptr);
    EXPECT_EQ(listener.Count, 1);
    EXPECT_EQ(listener.LastPath, source);
    EXPECT_EQ(listener.LastKind, ZEngine::Core::VFS::WatchEventKind::Deleted);
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSImportPublicationTest, RenameOutOfEngineCacheIsANewUserAsset)
{
    MemoryManager manager{};
    manager.Initialize(ZMega(2), {});
    ZEngine::Core::VFS::VFSContext context{};
    ListenerCounter                listener{};
    context.Initialize(&manager.MainArena);
    ZEngine::Core::VFS::VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
    auto event = MakeEvent(ArtifactPathNative);
    event.Kind = ZEngine::Core::VFS::WatchEventKind::Renamed;
    ZEngine::Helpers::secure_strcpy(event.OldPath, sizeof(event.OldPath), CachePathNative);
    ZEngine::Core::VFS::VFSContextTestAccess::Deliver(context, event);

    EXPECT_EQ(listener.Count, 1);
    EXPECT_EQ(listener.LastKind, ZEngine::Core::VFS::WatchEventKind::Created);
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, PreservesRegistryAndReplaysEventsAfterRelease)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(32), {});
    AssetRegistry registry = {};
    registry.Initialize(&manager.MainArena);
    const auto   id   = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    MetaFileData meta = {};
    meta.AssetUUID    = id;
    const auto source = VFSPath::Parse("/Assets/Meshes/robot.zemesh").Value();
    ASSERT_TRUE(registry.Register(id, ZEngine::Managers::AssetType::MESH, source, meta).IsOk());
    VFSContext      context  = {};
    ListenerCounter listener = {};
    context.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
    VFSContextTestAccess::SetRegistry(context, &registry);
    VFSWatchDeferral pause = {};
    ASSERT_TRUE(pause.TryAcquire(&context));
    EXPECT_FALSE(pause.HasCoverage());
    uint64_t revision = 0;
    ASSERT_TRUE(pause.Revision(&revision));
    EXPECT_EQ(revision, 1u);
    EXPECT_FALSE(pause.Changed());
    VFSContextTestAccess::Deliver(context, MakeEvent(CachePathNative));
    EXPECT_FALSE(pause.Changed());
    ASSERT_TRUE(pause.Revision(&revision));
    EXPECT_EQ(revision, 1u);
    auto modified = MakeEvent(ArtifactPathNative);
    auto deleted  = modified;
    deleted.Kind  = WatchEventKind::Deleted;
    VFSContextTestAccess::Deliver(context, modified);
    VFSContextTestAccess::Deliver(context, deleted);
    ASSERT_TRUE(pause.Revision(&revision));
    EXPECT_EQ(revision, 3u);
    EXPECT_TRUE(pause.Changed());
    EXPECT_FALSE(pause.Overflowed());
    context.Tick();
    EXPECT_NE(registry.FindByUUID(id), nullptr);
    EXPECT_EQ(listener.Count, 0);
    pause.Reset();
    EXPECT_FALSE(pause.Revision(&revision));
    VFSWatchDeferral another = {};
    EXPECT_FALSE(another.TryAcquire(&context));
    context.Tick();
    EXPECT_EQ(listener.Count, 2);
    EXPECT_EQ(listener.LastKind, WatchEventKind::Deleted);
    EXPECT_EQ(registry.FindByUUID(id), nullptr);
    ASSERT_TRUE(another.TryAcquire(&context));
    another.Reset();
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, OverflowIsReportedAndReplayIsBounded)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(2), {});
    VFSContext      context  = {};
    ListenerCounter listener = {};
    context.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
    VFSWatchDeferral pause = {};
    ASSERT_TRUE(pause.TryAcquire(&context));
    for (uint32_t index = 0; index < 70; ++index)
    {
        VFSContextTestAccess::Deliver(context, MakeEvent(OtherPathNative));
    }
    EXPECT_TRUE(pause.Changed());
    EXPECT_TRUE(pause.Overflowed());
    uint64_t revision = 0;
    EXPECT_FALSE(pause.Revision(&revision));
    EXPECT_TRUE(context.WatchRecoveryRequired());
    EXPECT_EQ(listener.Count, 0);
    pause.Reset();
    VFSWatchDeferral again = {};
    for (uint32_t tick = 0; tick < 4; ++tick)
    {
        context.Tick();
        EXPECT_EQ(listener.Count, (tick + 1) * 16);
        EXPECT_FALSE(again.TryAcquire(&context));
    }
    context.Tick(); // The overflow rescan marker is replayed separately.
    EXPECT_FALSE(again.TryAcquire(&context));
    EXPECT_TRUE(context.WatchRecoveryRequired());
    context.Shutdown();
    context.Initialize(&manager.MainArena);
    EXPECT_TRUE(context.WatchRecoveryRequired());
    EXPECT_FALSE(again.TryAcquire(&context));
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, NativeOverflowDuringImportPublicationRemainsVisibleAfterTheScanRequest)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(2), {});
    VFSContext context = {};
    context.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(context, ProjectRootNative, nullptr, nullptr);
    const auto                        publication = context.BeginImportPublication();
    ZEngine::Core::VFS::VFSWatchEvent overflow    = {};
    overflow.Kind                                 = WatchEventKind::Overflow;
    overflow.ObservedAtNanoseconds                = ZEngine::Core::VFS::VFSWatchTimestampNowNanoseconds();
    VFSContextTestAccess::Deliver(context, overflow);
    EXPECT_TRUE(context.WatchRecoveryRequired());
    context.EndImportPublication(publication);
    context.Tick();
    VFSWatchDeferral pause = {};
    EXPECT_FALSE(pause.TryAcquire(&context));
    EXPECT_TRUE(context.WatchRecoveryRequired());
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, NativeOverflowBeforePreparationBlocksFutureDeferral)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(2), {});
    VFSContext context = {};
    context.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(context, ProjectRootNative, nullptr, nullptr);
    ZEngine::Core::VFS::VFSWatchEvent overflow = {};
    overflow.Kind                              = WatchEventKind::Overflow;
    VFSContextTestAccess::Deliver(context, overflow);
    EXPECT_TRUE(context.WatchRecoveryRequired());
    VFSWatchDeferral pause = {};
    EXPECT_FALSE(pause.TryAcquire(&context));
    context.Tick();
    EXPECT_FALSE(pause.TryAcquire(&context));
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, OverflowRemainsWithRegistryWhenVFSContextIsReplaced)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(128), {});
    AssetRegistry existing = {};
    existing.Initialize(&manager.MainArena);
    VFSContext first = {};
    first.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(first, ProjectRootNative, nullptr, nullptr);
    VFSContextTestAccess::SetRegistry(first, &existing);
    VFSWatchDeferral first_pause = {};
    ASSERT_TRUE(first_pause.TryAcquire(&first));
    VFSContext observer = {};
    observer.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(observer, ProjectRootNative, nullptr, nullptr);
    VFSContextTestAccess::SetRegistry(observer, &existing);
    ZEngine::Core::VFS::VFSWatchEvent overflow = {};
    overflow.Kind                              = WatchEventKind::Overflow;
    VFSContextTestAccess::Deliver(observer, overflow);
    EXPECT_TRUE(existing.WatchRecoveryRequired());
    EXPECT_TRUE(first_pause.Changed());
    EXPECT_TRUE(first_pause.Overflowed());
    first_pause.Reset();
    observer.Shutdown();
    first.Shutdown();

    VFSContext replacement = {};
    replacement.Initialize(&manager.MainArena);
    VFSContextTestAccess::SetRegistry(replacement, &existing);
    EXPECT_TRUE(replacement.WatchRecoveryRequired());
    VFSWatchDeferral pause = {};
    EXPECT_FALSE(pause.TryAcquire(&replacement));
    replacement.Shutdown();

    AssetRegistry rebuilt = {};
    rebuilt.Initialize(&manager.MainArena);
    VFSContext fresh = {};
    fresh.Initialize(&manager.MainArena);
    VFSContextTestAccess::SetRegistry(fresh, &rebuilt);
    EXPECT_FALSE(fresh.WatchRecoveryRequired());
    ASSERT_TRUE(pause.TryAcquire(&fresh));
    pause.Reset();
    fresh.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, RecoveryObservationDefersNewEventsWithoutClearingExistingLoss)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(128), {});
    AssetRegistry registry = {};
    registry.Initialize(&manager.MainArena);
    VFSContext context = {};
    context.Initialize(&manager.MainArena);
    ListenerCounter listener = {};
    VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
    VFSContextTestAccess::SetRegistry(context, &registry);
    VFSWatchDeferral observation = {};
    EXPECT_FALSE(observation.TryAcquireRecovery(&context));
    registry.MarkWatchRecoveryRequired();
    EXPECT_FALSE(observation.TryAcquire(&context));
    ASSERT_TRUE(observation.TryAcquireRecovery(&context));
    EXPECT_FALSE(observation.Changed());
    EXPECT_FALSE(observation.Overflowed());
    VFSContextTestAccess::Deliver(context, MakeEvent(CachePathNative));
    EXPECT_FALSE(observation.Changed());
    VFSContextTestAccess::Deliver(context, MakeEvent(ArtifactPathNative));
    EXPECT_TRUE(observation.Changed());
    EXPECT_FALSE(observation.Overflowed());
    EXPECT_EQ(listener.Count, 0);
    VFSWatchDeferral moved = std::move(observation);
    EXPECT_FALSE(observation);
    EXPECT_TRUE(moved.Changed());
    moved.Reset();
    context.Tick();
    EXPECT_EQ(listener.Count, 1);
    EXPECT_TRUE(context.WatchRecoveryRequired());
    ASSERT_TRUE(observation.TryAcquireRecovery(&context));
    EXPECT_FALSE(observation.Changed());
    std::thread concurrent_loss([&] { registry.MarkWatchRecoveryRequired(); });
    concurrent_loss.join();
    EXPECT_TRUE(observation.Changed());
    EXPECT_TRUE(observation.Overflowed());
    observation.Reset();
    ASSERT_TRUE(observation.TryAcquireRecovery(&context));
    context.ShutdownWatcher();
    EXPECT_TRUE(observation.Changed());
    EXPECT_TRUE(observation.Overflowed());
    observation.Reset();
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, WatcherInitializationFailureBlocksPlayDeferral)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(128), {});
    AssetRegistry registry = {};
    registry.Initialize(&manager.MainArena);
    VFSContext context = {};
    context.Initialize(&manager.MainArena);
    context.InitWatcher("", nullptr, nullptr, &registry);
    EXPECT_TRUE(context.WatchRecoveryRequired());
    EXPECT_TRUE(registry.WatchRecoveryRequired());
    VFSWatchDeferral play = {};
    EXPECT_FALSE(play.TryAcquire(&context));
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, OverlongProjectRootDoesNotWatchATruncatedPath)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(128), {});
    AssetRegistry registry = {};
    registry.Initialize(&manager.MainArena);
    VFSContext context = {};
    context.Initialize(&manager.MainArena);
    std::array<char, MAX_FILE_PATH_COUNT + 1> root = {};
    root.fill('a');
    root.back() = '\0';
    context.InitWatcher(root.data(), nullptr, nullptr, &registry);
    EXPECT_TRUE(context.WatchRecoveryRequired());
    EXPECT_TRUE(registry.WatchRecoveryRequired());
    VFSWatchDeferral play = {};
    EXPECT_FALSE(play.TryAcquire(&context));
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, PendingAndNewDebouncedEventsCannotPassAnActiveObservation)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(4), {});
    {
        VFSContext context = {};
        context.Initialize(&manager.MainArena);
        ListenerCounter listener = {};
        VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
        QueuedPlatformWatcher              platform = {};
        ZEngine::Core::VFS::VFSFileWatcher watcher(&platform, std::chrono::hours(1));
        watcher.Initialize(&manager.MainArena);
        ASSERT_NE(watcher.Watch(ProjectRootNative, true, [&](const auto& event) { VFSContextTestAccess::Deliver(context, event); }), ZEngine::Core::VFS::INVALID_WATCH_HANDLE);
        VFSContextTestAccess::SetFileWatcher(context, &watcher);
        VFSContextTestAccess::SetPlatformWatcher(context, &platform);

        platform.Events.push_back(MakeEvent(ArtifactPathNative));
        context.Tick();
        ASSERT_TRUE(watcher.HasPendingEvents());
        VFSWatchDeferral pause = {};
        EXPECT_FALSE(pause.TryAcquire(&context));
        watcher.Tick(true);
        EXPECT_EQ(listener.Count, 1);
        ASSERT_TRUE(pause.TryAcquire(&context));
        EXPECT_TRUE(pause.HasCoverage());

        platform.Events.push_back(MakeEvent(OtherPathNative));
        watcher.Tick(false);
        EXPECT_FALSE(pause.HasCoverage());
        context.Tick();
        EXPECT_TRUE(pause.HasCoverage());
        EXPECT_TRUE(pause.Changed());
        EXPECT_EQ(listener.Count, 1);
        pause.Reset();
        context.Tick();
        EXPECT_EQ(listener.Count, 2);
        VFSContextTestAccess::SetFileWatcher(context, nullptr);
        VFSContextTestAccess::SetPlatformWatcher(context, nullptr);
        context.Shutdown();
    }
    manager.Shutdown();
}

#if defined(__APPLE__)
TEST(VFSWatchDeferralTest, ResolvedSymlinkRootReceivesAndRetainsNativeChanges)
{
    const auto root   = std::filesystem::temp_directory_path() / ("zengine-watch-alias-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto actual = root / "actual";
    const auto alias  = root / "alias";
    ASSERT_TRUE(std::filesystem::create_directories(actual));
    std::filesystem::create_directory_symlink(actual, alias);
    MemoryManager manager = {};
    manager.Initialize(ZMega(32), {});
    VFSContext      context  = {};
    ListenerCounter listener = {};
    context.Initialize(&manager.MainArena);
    context.InitWatcher(alias.string().c_str(), nullptr, nullptr, nullptr, nullptr, &CountEvent, &listener);
    VFSWatchDeferral pause = {};
    ASSERT_TRUE(pause.TryAcquire(&context));
    ASSERT_TRUE(pause.HasCoverage());
    uint64_t initial = 0;
    ASSERT_TRUE(pause.Revision(&initial));
    std::ofstream(actual / "probe.lua") << "return {}\n";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    uint64_t   revision = initial;
    while (revision == initial && std::chrono::steady_clock::now() < deadline)
    {
        context.Tick();
        (void) pause.Revision(&revision);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_GT(revision, initial);
    EXPECT_EQ(listener.Count, 0);
    pause.Reset();
    context.Tick();
    EXPECT_GT(listener.Count, 0);
    context.Shutdown();
    manager.Shutdown();
    std::filesystem::remove_all(root);
}
#endif

TEST(VFSWatchDeferralTest, RecoveryObservationDetectsAnotherOverflow)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(128), {});
    AssetRegistry registry = {};
    registry.Initialize(&manager.MainArena);
    VFSContext context = {};
    context.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(context, ProjectRootNative, nullptr, nullptr);
    VFSContextTestAccess::SetRegistry(context, &registry);
    registry.MarkWatchRecoveryRequired();
    VFSWatchDeferral observation = {};
    ASSERT_TRUE(observation.TryAcquireRecovery(&context));
    for (uint32_t i = 0; i < 65; ++i)
    {
        VFSContextTestAccess::Deliver(context, MakeEvent(ArtifactPathNative));
    }
    EXPECT_TRUE(observation.Changed());
    EXPECT_TRUE(observation.Overflowed());
    observation.Reset();
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, ActiveImportPublicationCannotBeOverlappedSilently)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(2), {});
    VFSContext      context  = {};
    ListenerCounter listener = {};
    context.Initialize(&manager.MainArena);
    VFSContextTestAccess::Configure(context, ProjectRootNative, &CountEvent, &listener);
    auto             publication = context.BeginImportPublication();
    VFSWatchDeferral pause       = {};
    EXPECT_FALSE(pause.TryAcquire(&context));
    context.EndImportPublication(publication);
    ASSERT_TRUE(pause.TryAcquire(&context));
    publication = context.BeginImportPublication();
    EXPECT_TRUE(pause.Changed());
    VFSContextTestAccess::Deliver(context, MakeEvent(OtherPathNative));
    context.EndImportPublication(publication);
    EXPECT_EQ(listener.Count, 0);
    pause.Reset();
    context.Tick();
    EXPECT_EQ(listener.Count, 1);
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, ShutdownInvalidatesOutstandingLeaseAndAllowsSafeReinitialization)
{
    MemoryManager manager = {};
    manager.Initialize(ZMega(2), {});
    VFSContext context = {};
    context.Initialize(&manager.MainArena);
    VFSWatchDeferral old = {};
    ASSERT_TRUE(old.TryAcquire(&context));
    context.Shutdown();
    EXPECT_TRUE(old.Changed());
    context.Initialize(&manager.MainArena);
    VFSWatchDeferral current = {};
    ASSERT_TRUE(current.TryAcquire(&context));
    old.Reset(); // A stale lease cannot release the new owner's deferral.
    VFSWatchDeferral competing = {};
    EXPECT_FALSE(competing.TryAcquire(&context));
    current.Reset();
    ASSERT_TRUE(competing.TryAcquire(&context));
    competing.Reset();
    context.Shutdown();
    manager.Shutdown();
}

TEST(VFSWatchDeferralTest, WaitsForScanCompletionCallbackBeforeAdmission)
{
    struct CallbackGate
    {
        std::mutex              Mutex   = {};
        std::condition_variable Changed = {};
        bool                    Entered = false;
        bool                    Release = false;
        static void             OnComplete(void* opaque, ZEngine::Core::VFS::ScanStats)
        {
            auto&            gate = *static_cast<CallbackGate*>(opaque);
            std::unique_lock lock(gate.Mutex);
            gate.Entered = true;
            gate.Changed.notify_all();
            gate.Changed.wait(lock, [&] { return gate.Release; });
        }
    } gate;
    MemoryManager manager = {};
    manager.Initialize(ZGiga(1), {});
    {
        VFSContext context = {};
        context.Initialize(&manager.MainArena);
        ZEngine::Core::VFS::VFSMemoryBackend backend = {};
        backend.Initialize(&manager.MainArena);
        ASSERT_TRUE(context.Mount(&backend, VFSPath::Root(), 0).Succeeded());
        ZEngine::Core::VFS::VFSDirectoryCache cache = {};
        cache.Initialize(&manager.MainArena);
        ZEngine::Core::VFS::VFSScanner scanner = {};
        scanner.Initialize(&manager.MainArena);
        scanner.SetOnScanComplete(&gate, &CallbackGate::OnComplete);
        VFSContextTestAccess::SetScanner(context, &scanner, &cache);
        const bool owns_pool = !ZEngine::Helpers::ThreadPoolHelper::IsInitialized();
        ZEngine::Helpers::ThreadPoolHelper::Initialize();
        struct Drain
        {
            CallbackGate&                   Gate;
            ZEngine::Core::VFS::VFSScanner& Scanner;
            VFSContext&                     Context;
            bool                            OwnsPool;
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
                    while (!Scanner.IsQuiescent())
                    {
                        std::this_thread::yield();
                    }
                }
                Context.ShutdownWatcher();
            }
        } drain{gate, scanner, context, owns_pool};
        ASSERT_TRUE(scanner.Scan(&context, VFSPath::Root(), &cache));
        {
            std::unique_lock lock(gate.Mutex);
            ASSERT_TRUE(gate.Changed.wait_for(lock, std::chrono::seconds(5), [&] { return gate.Entered; }));
        }
        EXPECT_FALSE(scanner.IsScanning());
        EXPECT_FALSE(scanner.IsQuiescent());
        VFSWatchDeferral pause = {};
        EXPECT_FALSE(pause.TryAcquire(&context));
        {
            std::lock_guard lock(gate.Mutex);
            gate.Release = true;
            gate.Changed.notify_all();
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!pause.TryAcquire(&context) && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }
        ASSERT_TRUE(pause);
        pause.Reset();
    }
    manager.Shutdown();
}
