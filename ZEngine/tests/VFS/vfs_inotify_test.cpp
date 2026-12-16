#if defined(__linux__)
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/Platform/VFSInotifyWatcher.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <gtest/gtest.h>
#include <sys/inotify.h>
#include <unistd.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace ZEngine::Core::VFS;
using ZEngine::Core::Containers::Array;
using ZEngine::Core::Memory::MemoryManager;
using ZEngine::Helpers::secure_strcmp;

namespace ZEngine::Core::VFS
{
    struct VFSInotifyWatcherTestAccess
    {
        static bool Deliver(VFSInotifyWatcher& watcher, uint32_t mask, uint32_t cookie, const char* name)
        {
            const auto first = watcher.m_wd_to_entry.begin();
            if (first == watcher.m_wd_to_entry.end())
            {
                return false;
            }
            alignas(inotify_event) char buffer[sizeof(inotify_event) + 256] = {};
            const size_t                length                              = Helpers::secure_strlen(name) + 1;
            if (length > sizeof(buffer) - sizeof(inotify_event))
            {
                return false;
            }
            auto* raw   = reinterpret_cast<inotify_event*>(buffer);
            raw->wd     = (*first).first;
            raw->mask   = mask;
            raw->cookie = cookie;
            raw->len    = static_cast<uint32_t>((length + 3) & ~size_t{3});
            if (Helpers::secure_memcpy(raw->name, sizeof(buffer) - sizeof(inotify_event), name, length) != Helpers::MEMORY_OP_SUCCESS)
            {
                return false;
            }
            watcher.TranslateBuffer(buffer, sizeof(inotify_event) + raw->len);
            return true;
        }

        static void Finish(VFSInotifyWatcher& watcher, bool read_failed = false)
        {
            watcher.FinishPendingEvents(read_failed);
        }

        static bool DeliverCreates(VFSInotifyWatcher& watcher)
        {
            const auto first = watcher.m_wd_to_entry.begin();
            if (first == watcher.m_wd_to_entry.end())
            {
                return false;
            }
            alignas(inotify_event) char buffer[4 * (sizeof(inotify_event) + 4)] = {};
            for (uint32_t index = 0; index < 4; ++index)
            {
                auto* raw    = reinterpret_cast<inotify_event*>(buffer + index * (sizeof(inotify_event) + 4));
                raw->wd      = (*first).first;
                raw->mask    = IN_CREATE;
                raw->len     = 4;
                raw->name[0] = static_cast<char>('a' + index);
            }
            watcher.TranslateBuffer(buffer, sizeof(buffer));
            return true;
        }
    };
} // namespace ZEngine::Core::VFS

namespace
{
    class VFSInotifyWatcherTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            m_manager.Initialize(ZMega(2), {});
            m_events.init(&m_manager.MainArena, 32);

            std::error_code ec;
            m_root = std::filesystem::temp_directory_path() / "zengine_vfs_inotify_tests";
            std::filesystem::remove_all(m_root, ec);
            std::filesystem::create_directories(m_root, ec);
        }

        void TearDown() override
        {
            std::error_code ec;
            std::filesystem::remove_all(m_root, ec);

            m_manager.Shutdown();
        }

        void Init(VFSInotifyWatcher& watcher)
        {
            watcher.Initialize(&m_manager.MainArena);
        }

        void WriteFile(const std::filesystem::path& path, const char* contents)
        {
            std::ofstream out(path);
            out << contents;
        }

        void Drain(VFSInotifyWatcher& watcher)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{120});

            m_events.clear();
            watcher.Poll([](void* ctx, const VFSWatchEvent& ev) { reinterpret_cast<VFSInotifyWatcherTest*>(ctx)->m_events.push(ev); }, this);
        }

        bool Contains(const char* path, WatchEventKind kind) const
        {
            for (size_t i = 0; i < m_events.size(); ++i)
            {
                if (m_events[i].Kind == kind && secure_strcmp(m_events[i].Path, path) == 0)
                {
                    return true;
                }
            }
            return false;
        }

        bool ContainsPath(const char* path) const
        {
            for (size_t i = 0; i < m_events.size(); ++i)
            {
                if (secure_strcmp(m_events[i].Path, path) == 0)
                {
                    return true;
                }
            }
            return false;
        }

        size_t EventCount() const
        {
            return m_events.size();
        }

        MemoryManager         m_manager;
        Array<VFSWatchEvent>  m_events;
        std::filesystem::path m_root;
    };
} // namespace

TEST_F(VFSInotifyWatcherTest, ReportsFileCreation)
{
    VFSInotifyWatcher watcher;
    Init(watcher);
    ASSERT_TRUE(watcher.IsValid());

    const WatchHandle handle = watcher.AddWatch(m_root.c_str(), /*recursive=*/false);
    ASSERT_NE(handle, INVALID_WATCH_HANDLE);

    const auto file = m_root / "created.glb";
    WriteFile(file, "x");

    Drain(watcher);
    EXPECT_TRUE(Contains(file.c_str(), WatchEventKind::Created));
}

TEST_F(VFSInotifyWatcherTest, OverlongEventReportsLossInsteadOfATruncatedPath)
{
    VFSInotifyWatcher watcher = {};
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);
    const std::string name(240, 'x');
    ASSERT_GE(m_root.string().size() + 1 + name.size(), MAX_FILE_PATH_COUNT);
    ASSERT_TRUE(VFSInotifyWatcherTestAccess::Deliver(watcher, IN_CREATE, 0, name.c_str()));
    watcher.Poll([](void* context, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(context)->push(event); }, &m_events);
    ASSERT_EQ(EventCount(), 1u);
    EXPECT_EQ(m_events[0].Kind, WatchEventKind::Overflow);
    EXPECT_EQ(watcher.AddWatch(std::string(MAX_FILE_PATH_COUNT, 'x').c_str(), false), INVALID_WATCH_HANDLE);
}

TEST_F(VFSInotifyWatcherTest, InaccessibleRecursiveDirectoryReportsLostCoverage)
{
    if (::geteuid() == 0)
    {
        GTEST_SKIP() << "The root user bypasses directory permissions";
    }
    const auto      restricted = m_root / "restricted";
    std::error_code error      = {};
    ASSERT_TRUE(std::filesystem::create_directory(restricted, error));
    ASSERT_FALSE(error);
    struct RestorePermissions
    {
        std::filesystem::path Path = {};
        ~RestorePermissions()
        {
            std::error_code ignored = {};
            std::filesystem::permissions(Path, std::filesystem::perms::owner_all, ignored);
        }
    } restore = {restricted};
    std::filesystem::permissions(restricted, std::filesystem::perms::none, error);
    ASSERT_FALSE(error);
    VFSInotifyWatcher watcher = {};
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), true), INVALID_WATCH_HANDLE);
    Drain(watcher);
    bool lost = false;
    for (size_t i = 0; i < m_events.size(); ++i)
    {
        lost |= m_events[i].Kind == WatchEventKind::Overflow;
    }
    EXPECT_TRUE(lost);
}

TEST_F(VFSInotifyWatcherTest, ReportsFileModification)
{
    VFSInotifyWatcher watcher;
    Init(watcher);

    const auto file = m_root / "existing.glb";
    WriteFile(file, "first");

    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);

    WriteFile(file, "second");

    Drain(watcher);
    EXPECT_TRUE(Contains(file.c_str(), WatchEventKind::Modified));
}

TEST_F(VFSInotifyWatcherTest, ReportsFileDeletion)
{
    VFSInotifyWatcher watcher;
    Init(watcher);

    const auto file = m_root / "doomed.glb";
    WriteFile(file, "x");

    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);

    std::error_code ec;
    std::filesystem::remove(file, ec);

    Drain(watcher);
    EXPECT_TRUE(Contains(file.c_str(), WatchEventKind::Deleted));
}

TEST_F(VFSInotifyWatcherTest, RenameWithinRootFusesIntoSingleEvent)
{
    VFSInotifyWatcher watcher;
    Init(watcher);

    const auto original = m_root / "old.glb";
    const auto renamed  = m_root / "new.glb";
    WriteFile(original, "x");

    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);

    std::error_code ec;
    std::filesystem::rename(original, renamed, ec);
    ASSERT_FALSE(ec);

    Drain(watcher);

    bool found = false;
    for (size_t i = 0; i < EventCount(); ++i)
    {
        if (m_events[i].Kind == WatchEventKind::Renamed)
        {
            EXPECT_STREQ(renamed.c_str(), m_events[i].Path);
            EXPECT_STREQ(original.c_str(), m_events[i].OldPath);
            found = true;
        }
    }
    EXPECT_TRUE(found) << "no Renamed event produced";
}

TEST_F(VFSInotifyWatcherTest, MoveOutOfRootBecomesDelete)
{
    VFSInotifyWatcher watcher;
    Init(watcher);

    const auto inside  = m_root / "leaving.glb";
    const auto outside = std::filesystem::temp_directory_path() / "zengine_vfs_inotify_outside.glb";
    WriteFile(inside, "x");

    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);

    std::error_code ec;
    std::filesystem::rename(inside, outside, ec);

    Drain(watcher);
    EXPECT_TRUE(Contains(inside.c_str(), WatchEventKind::Deleted));

    std::filesystem::remove(outside, ec);
}

TEST_F(VFSInotifyWatcherTest, RenameNamesInSeparateReadBuffersStayPaired)
{
    VFSInotifyWatcher watcher = {};
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);
    ASSERT_TRUE(VFSInotifyWatcherTestAccess::Deliver(watcher, IN_MOVED_FROM, 123, "old.glb"));
    ASSERT_TRUE(VFSInotifyWatcherTestAccess::Deliver(watcher, IN_MOVED_TO, 123, "new.glb"));
    VFSInotifyWatcherTestAccess::Finish(watcher);
    watcher.Poll([](void* ctx, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(ctx)->push(event); }, &m_events);

    ASSERT_EQ(EventCount(), 1u);
    EXPECT_EQ(m_events[0].Kind, WatchEventKind::Renamed);
    EXPECT_STREQ(m_events[0].OldPath, (m_root / "old.glb").c_str());
    EXPECT_STREQ(m_events[0].Path, (m_root / "new.glb").c_str());
}

TEST_F(VFSInotifyWatcherTest, SaturatedNativeBatchAndQueueReportLossWithoutArenaGrowth)
{
    VFSInotifyWatcher watcher = {};
    watcher.Initialize(&m_manager.MainArena, 64, 2);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);
    const auto used = m_manager.MainArena.m_current_offset;
    ASSERT_TRUE(VFSInotifyWatcherTestAccess::DeliverCreates(watcher));
    watcher.Poll([](void* context, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(context)->push(event); }, &m_events);
    ASSERT_EQ(EventCount(), 3u);
    EXPECT_EQ(m_events[2].Kind, WatchEventKind::Overflow);
    m_events.clear();
    for (int index = 0; index < 4; ++index)
    {
        const auto name = std::to_string(index);
        ASSERT_TRUE(VFSInotifyWatcherTestAccess::Deliver(watcher, IN_CREATE, 0, name.c_str()));
    }
    watcher.Poll([](void* context, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(context)->push(event); }, &m_events);
    ASSERT_EQ(EventCount(), 3u);
    EXPECT_EQ(m_events[2].Kind, WatchEventKind::Overflow);
    EXPECT_EQ(m_manager.MainArena.m_current_offset, used);
}

TEST_F(VFSInotifyWatcherTest, RecursiveDirectoryCapacityReportsLostCoverage)
{
    std::error_code error = {};
    for (int index = 0; index < 5; ++index)
    {
        ASSERT_TRUE(std::filesystem::create_directory(m_root / std::to_string(index), error));
        ASSERT_FALSE(error);
    }
    VFSInotifyWatcher watcher = {};
    watcher.Initialize(&m_manager.MainArena, 64, 2);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), true), INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.DescriptorCount(), 4u);
    watcher.Poll([](void* context, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(context)->push(event); }, &m_events);
    EXPECT_TRUE(Contains("", WatchEventKind::Overflow));
}

TEST_F(VFSInotifyWatcherTest, UnmatchedMoveAndReadFailureReportLostContinuity)
{
    VFSInotifyWatcher watcher = {};
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);
    ASSERT_TRUE(VFSInotifyWatcherTestAccess::Deliver(watcher, IN_MOVED_FROM, 123, "old.glb"));
    VFSInotifyWatcherTestAccess::Finish(watcher);
    VFSInotifyWatcherTestAccess::Finish(watcher, true);
    watcher.Poll([](void* ctx, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(ctx)->push(event); }, &m_events);

    ASSERT_EQ(EventCount(), 2u);
    EXPECT_EQ(m_events[0].Kind, WatchEventKind::Deleted);
    EXPECT_EQ(m_events[1].Kind, WatchEventKind::Overflow);
}

TEST_F(VFSInotifyWatcherTest, MovingWatchedRootReportsLostCoverage)
{
    const auto      watched = m_root / "watched";
    const auto      moved   = m_root / "moved";
    std::error_code error   = {};
    ASSERT_TRUE(std::filesystem::create_directory(watched, error));
    ASSERT_FALSE(error);
    VFSInotifyWatcher watcher = {};
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(watched.c_str(), true), INVALID_WATCH_HANDLE);
    std::filesystem::rename(watched, moved, error);
    ASSERT_FALSE(error);
    Drain(watcher);
    EXPECT_TRUE(Contains("", WatchEventKind::Overflow));
}

TEST_F(VFSInotifyWatcherTest, UnexpectedRootWatchRemovalReportsLostCoverage)
{
    VFSInotifyWatcher watcher = {};
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);
    ASSERT_TRUE(VFSInotifyWatcherTestAccess::Deliver(watcher, IN_IGNORED, 0, ""));
    watcher.Poll([](void* context, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(context)->push(event); }, &m_events);
    EXPECT_TRUE(Contains("", WatchEventKind::Overflow));
}

TEST_F(VFSInotifyWatcherTest, RecursiveWatchCoversExistingSubdirectories)
{
    std::error_code ec;
    std::filesystem::create_directories(m_root / "assets" / "meshes", ec);

    VFSInotifyWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), /*recursive=*/true), INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.DescriptorCount(), 3u);

    const auto nested = m_root / "assets" / "meshes" / "deep.glb";
    WriteFile(nested, "x");

    Drain(watcher);
    EXPECT_TRUE(Contains(nested.c_str(), WatchEventKind::Created));
}

TEST_F(VFSInotifyWatcherTest, NonRecursiveWatchIgnoresSubdirectories)
{
    std::error_code ec;
    std::filesystem::create_directories(m_root / "assets", ec);

    VFSInotifyWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), /*recursive=*/false), INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.DescriptorCount(), 1u);

    const auto nested = m_root / "assets" / "hidden.glb";
    WriteFile(nested, "x");

    Drain(watcher);
    EXPECT_FALSE(ContainsPath(nested.c_str()));
}

TEST_F(VFSInotifyWatcherTest, NewDirectoryGetsWatchedAutomatically)
{
    VFSInotifyWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), /*recursive=*/true), INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.DescriptorCount(), 1u);

    std::error_code ec;
    std::filesystem::create_directory(m_root / "late", ec);
    Drain(watcher);

    EXPECT_EQ(watcher.DescriptorCount(), 2u);

    const auto nested = m_root / "late" / "inside.glb";
    WriteFile(nested, "x");

    Drain(watcher);
    EXPECT_TRUE(Contains(nested.c_str(), WatchEventKind::Created));
}

TEST_F(VFSInotifyWatcherTest, RemoveWatchReleasesEveryDescriptorInTheSubtree)
{
    std::error_code ec;
    std::filesystem::create_directories(m_root / "a" / "b", ec);

    VFSInotifyWatcher watcher;
    Init(watcher);
    const WatchHandle handle = watcher.AddWatch(m_root.c_str(), /*recursive=*/true);
    ASSERT_NE(handle, INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.DescriptorCount(), 3u);

    watcher.RemoveWatch(handle);
    EXPECT_EQ(watcher.DescriptorCount(), 0u);

    WriteFile(m_root / "ignored.glb", "x");
    Drain(watcher);
    EXPECT_EQ(EventCount(), 0u);
}

TEST_F(VFSInotifyWatcherTest, AddWatchOnMissingDirectoryFails)
{
    VFSInotifyWatcher watcher;
    Init(watcher);
    EXPECT_EQ(watcher.AddWatch((m_root / "does_not_exist").c_str(), false), INVALID_WATCH_HANDLE);
}

TEST_F(VFSInotifyWatcherTest, AddWatchBeforeInitializeFails)
{
    VFSInotifyWatcher watcher;
    EXPECT_FALSE(watcher.IsValid());
    EXPECT_EQ(watcher.AddWatch(m_root.c_str(), false), INVALID_WATCH_HANDLE);
}

TEST_F(VFSInotifyWatcherTest, BackgroundThreadDeliversEvents)
{
    VFSInotifyWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(m_root.c_str(), /*recursive=*/true), INVALID_WATCH_HANDLE);

    watcher.StartThread();

    const auto file = m_root / "threaded.glb";
    WriteFile(file, "x");

    Drain(watcher);
    watcher.StopThread();

    EXPECT_TRUE(Contains(file.c_str(), WatchEventKind::Created));
}

TEST_F(VFSInotifyWatcherTest, StopThreadIsSafeWithoutStart)
{
    VFSInotifyWatcher watcher;
    Init(watcher);
    watcher.StopThread();
    SUCCEED();
}
#endif // __linux__
