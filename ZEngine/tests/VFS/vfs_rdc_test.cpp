#if defined(_WIN32)
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/Platform/VFSRDCWatcher.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <gtest/gtest.h>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <thread>

using namespace ZEngine::Core::VFS;
using ZEngine::Core::Containers::Array;
using ZEngine::Core::Memory::MemoryManager;
using ZEngine::Helpers::secure_strcmp;

namespace ZEngine::Core::VFS
{
    struct VFSRDCWatcherTestAccess
    {
        struct Notification
        {
            DWORD          Action = 0;
            const wchar_t* Name   = nullptr;
        };

        static bool Deliver(VFSRDCWatcher& watcher, const char* root, std::initializer_list<Notification> notifications)
        {
            VFSRDCWatcher::WatchEntry entry = {};
            Helpers::secure_strcpy(entry.Root, sizeof(entry.Root), root);
            size_t                   offset   = 0;
            FILE_NOTIFY_INFORMATION* previous = nullptr;
            for (const Notification& notification : notifications)
            {
                const size_t name_bytes  = std::wcslen(notification.Name) * sizeof(wchar_t);
                const size_t record_size = (offsetof(FILE_NOTIFY_INFORMATION, FileName) + name_bytes + sizeof(DWORD) - 1) & ~(sizeof(DWORD) - 1);
                if (record_size > sizeof(entry.Buffer) - offset)
                {
                    return false;
                }
                if (previous)
                {
                    previous->NextEntryOffset = static_cast<DWORD>(entry.Buffer + offset - reinterpret_cast<BYTE*>(previous));
                }
                auto* info            = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(entry.Buffer + offset);
                info->NextEntryOffset = 0;
                info->Action          = notification.Action;
                info->FileNameLength  = static_cast<DWORD>(name_bytes);
                if (Helpers::secure_memcpy(info->FileName, sizeof(entry.Buffer) - offset - offsetof(FILE_NOTIFY_INFORMATION, FileName), notification.Name, name_bytes) != 0)
                {
                    return false;
                }
                previous  = info;
                offset   += record_size;
            }
            if (!offset)
            {
                return false;
            }
            watcher.ProcessNotifications(&entry, static_cast<DWORD>(offset));
            return true;
        }
    };
} // namespace ZEngine::Core::VFS

namespace
{
    struct ExpectedPath
    {
        char Value[MAX_FILE_PATH_COUNT] = {};

        explicit ExpectedPath(const std::filesystem::path& path)
        {
            const int written = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, Value, sizeof(Value) - 1, nullptr, nullptr);
            if (written <= 0)
            {
                Value[0] = '\0';
            }

            for (char* c = Value; *c != '\0'; ++c)
            {
                if (*c == '/')
                {
                    *c = '\\';
                }
            }
        }

        const char* Get() const
        {
            return Value;
        }
    };

    class VFSRDCWatcherTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            m_manager.Initialize(ZMega(2), {});
            m_events.init(&m_manager.MainArena, 32);

            std::error_code ec;
            m_root = std::filesystem::temp_directory_path() / "zengine_vfs_rdc_tests";
            std::filesystem::remove_all(m_root, ec);
            std::filesystem::create_directories(m_root, ec);

            const ExpectedPath root{m_root};
            ZEngine::Helpers::secure_strcpy(m_root_native, sizeof(m_root_native), root.Get());
        }

        void TearDown() override
        {
            std::error_code ec;
            std::filesystem::remove_all(m_root, ec);

            m_manager.Shutdown();
        }

        void Init(VFSRDCWatcher& watcher)
        {
            watcher.Initialize(&m_manager.MainArena);
        }

        void WriteFile(const std::filesystem::path& path, const char* contents)
        {
            std::ofstream out(path);
            out << contents;
        }

        const char* RootPath() const
        {
            return m_root_native;
        }

        void Drain(VFSRDCWatcher& watcher)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{200});

            m_events.clear();
            watcher.Poll([](void* ctx, const VFSWatchEvent& ev) { reinterpret_cast<VFSRDCWatcherTest*>(ctx)->m_events.push(ev); }, this);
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
        char                  m_root_native[MAX_FILE_PATH_COUNT] = {};
    };
} // namespace

TEST_F(VFSRDCWatcherTest, ReportsFileCreation)
{
    VFSRDCWatcher watcher;
    Init(watcher);
    ASSERT_TRUE(watcher.IsValid());

    const WatchHandle handle = watcher.AddWatch(RootPath(), /*recursive=*/false);
    ASSERT_NE(handle, INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.WatchCount(), 1u);

    const auto         file = m_root / "created.glb";
    const ExpectedPath expected{file};
    WriteFile(file, "x");

    Drain(watcher);
    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Created));
}

TEST_F(VFSRDCWatcherTest, OverlongNotificationReportsLossInsteadOfATruncatedPath)
{
    VFSRDCWatcher watcher = {};
    Init(watcher);
    const std::wstring name(240, L'x');
    ASSERT_GE(std::strlen(RootPath()) + 1 + name.size(), MAX_FILE_PATH_COUNT);
    ASSERT_TRUE(
        VFSRDCWatcherTestAccess::Deliver(
            watcher,
            RootPath(),
            {
            {FILE_ACTION_ADDED, name.c_str()}
    }));
    watcher.Poll([](void* context, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(context)->push(event); }, &m_events);
    ASSERT_EQ(EventCount(), 1u);
    EXPECT_EQ(m_events[0].Kind, WatchEventKind::Overflow);
    EXPECT_EQ(watcher.AddWatch(std::string(MAX_FILE_PATH_COUNT, 'x').c_str(), false), INVALID_WATCH_HANDLE);
}

TEST_F(VFSRDCWatcherTest, WatchesUtf8ProjectRoot)
{
    const auto      directory = m_root / std::filesystem::path(L"\u00e9\u6d4b\u8bd5");
    std::error_code error     = {};
    ASSERT_TRUE(std::filesystem::create_directory(directory, error));
    ASSERT_FALSE(error);
    const ExpectedPath root{directory};
    VFSRDCWatcher      watcher = {};
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(root.Get(), false), INVALID_WATCH_HANDLE);
    const auto         file = directory / "asset.glb";
    const ExpectedPath expected{file};
    WriteFile(file, "asset");
    Drain(watcher);
    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Created));
}

TEST_F(VFSRDCWatcherTest, ForwardSlashWatchRootEmitsNativePaths)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    const auto root = m_root.generic_string();
    ASSERT_NE(watcher.AddWatch(root.c_str(), /*recursive=*/true), INVALID_WATCH_HANDLE);

    std::error_code ec;
    std::filesystem::create_directory(m_root / "assets", ec);
    ASSERT_FALSE(ec);
    Drain(watcher);

    const auto         file = m_root / "assets" / "created.glb";
    const ExpectedPath expected{file};
    WriteFile(file, "x");

    Drain(watcher);
    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Created));
    for (size_t i = 0; i < EventCount(); ++i)
        EXPECT_EQ(std::strchr(m_events[i].Path, '/'), nullptr);
}

TEST_F(VFSRDCWatcherTest, ReportsFileModification)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    const auto         file = m_root / "existing.glb";
    const ExpectedPath expected{file};
    WriteFile(file, "first");

    ASSERT_NE(watcher.AddWatch(RootPath(), false), INVALID_WATCH_HANDLE);

    WriteFile(file, "second");

    Drain(watcher);
    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Modified));
}

TEST_F(VFSRDCWatcherTest, ReportsFileDeletion)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    const auto         file = m_root / "doomed.glb";
    const ExpectedPath expected{file};
    WriteFile(file, "x");

    ASSERT_NE(watcher.AddWatch(RootPath(), false), INVALID_WATCH_HANDLE);

    std::error_code ec;
    std::filesystem::remove(file, ec);

    Drain(watcher);
    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Deleted));
}

TEST_F(VFSRDCWatcherTest, RenameFusesIntoSingleEvent)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    const auto         original = m_root / "old.glb";
    const auto         renamed  = m_root / "new.glb";
    const ExpectedPath expected_original{original};
    const ExpectedPath expected_renamed{renamed};
    WriteFile(original, "x");

    ASSERT_NE(watcher.AddWatch(RootPath(), false), INVALID_WATCH_HANDLE);

    std::error_code ec;
    std::filesystem::rename(original, renamed, ec);
    ASSERT_FALSE(ec);

    Drain(watcher);

    bool found = false;
    for (size_t i = 0; i < EventCount(); ++i)
    {
        if (m_events[i].Kind == WatchEventKind::Renamed)
        {
            EXPECT_STREQ(expected_renamed.Get(), m_events[i].Path);
            EXPECT_STREQ(expected_original.Get(), m_events[i].OldPath);
            found = true;
        }
    }
    EXPECT_TRUE(found) << "no Renamed event produced";
}

TEST_F(VFSRDCWatcherTest, SplitRenameReportsLossInsteadOfDroppingOldName)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    ASSERT_TRUE(
        VFSRDCWatcherTestAccess::Deliver(
            watcher,
            RootPath(),
            {
            {FILE_ACTION_RENAMED_OLD_NAME, L"old.glb"}
    }));
    ASSERT_TRUE(
        VFSRDCWatcherTestAccess::Deliver(
            watcher,
            RootPath(),
            {
            {FILE_ACTION_RENAMED_NEW_NAME, L"new.glb"}
    }));
    watcher.Poll([](void* ctx, const VFSWatchEvent& ev) { static_cast<Array<VFSWatchEvent>*>(ctx)->push(ev); }, &m_events);

    EXPECT_TRUE(Contains("", WatchEventKind::Overflow));
    const ExpectedPath renamed{m_root / "new.glb"};
    EXPECT_TRUE(Contains(renamed.Get(), WatchEventKind::Created));
}

TEST_F(VFSRDCWatcherTest, SaturatedNativeBatchReportsLossWithoutArenaGrowth)
{
    VFSRDCWatcher watcher = {};
    watcher.Initialize(&m_manager.MainArena, 64, 2);
    const auto used = m_manager.MainArena.m_current_offset;
    ASSERT_TRUE(
        VFSRDCWatcherTestAccess::Deliver(
            watcher,
            RootPath(),
            {
            {FILE_ACTION_ADDED,   L"one"},
            {FILE_ACTION_ADDED,   L"two"},
            {FILE_ACTION_ADDED, L"three"},
            {FILE_ACTION_ADDED,  L"four"}
    }));
    watcher.Poll([](void* context, const VFSWatchEvent& event) { static_cast<Array<VFSWatchEvent>*>(context)->push(event); }, &m_events);
    ASSERT_EQ(EventCount(), 3u);
    EXPECT_EQ(m_events[2].Kind, WatchEventKind::Overflow);
    EXPECT_EQ(m_manager.MainArena.m_current_offset, used);
}

TEST_F(VFSRDCWatcherTest, AdjacentRenameNamesKeepTheOldPath)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    ASSERT_TRUE(
        VFSRDCWatcherTestAccess::Deliver(
            watcher,
            RootPath(),
            {
            {FILE_ACTION_RENAMED_OLD_NAME, L"old.glb"},
            {FILE_ACTION_RENAMED_NEW_NAME, L"new.glb"}
    }));
    watcher.Poll([](void* ctx, const VFSWatchEvent& ev) { static_cast<Array<VFSWatchEvent>*>(ctx)->push(ev); }, &m_events);

    ASSERT_EQ(EventCount(), 1u);
    const ExpectedPath original{m_root / "old.glb"};
    const ExpectedPath renamed{m_root / "new.glb"};
    EXPECT_EQ(m_events[0].Kind, WatchEventKind::Renamed);
    EXPECT_STREQ(m_events[0].OldPath, original.Get());
    EXPECT_STREQ(m_events[0].Path, renamed.Get());
}

TEST_F(VFSRDCWatcherTest, InterleavedRenameDoesNotFuseUnrelatedPaths)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    ASSERT_TRUE(
        VFSRDCWatcherTestAccess::Deliver(
            watcher,
            RootPath(),
            {
            {FILE_ACTION_RENAMED_OLD_NAME,   L"old.glb"},
            {        FILE_ACTION_MODIFIED, L"other.glb"},
            {FILE_ACTION_RENAMED_NEW_NAME,   L"new.glb"}
    }));
    watcher.Poll([](void* ctx, const VFSWatchEvent& ev) { static_cast<Array<VFSWatchEvent>*>(ctx)->push(ev); }, &m_events);

    EXPECT_TRUE(Contains("", WatchEventKind::Overflow));
    const ExpectedPath renamed{m_root / "new.glb"};
    EXPECT_TRUE(Contains(renamed.Get(), WatchEventKind::Created));
    EXPECT_FALSE(Contains(renamed.Get(), WatchEventKind::Renamed));
}

TEST_F(VFSRDCWatcherTest, RecursiveWatchIsASingleHandleAndSeesNestedFiles)
{
    std::error_code ec;
    std::filesystem::create_directories(m_root / "assets" / "meshes", ec);

    VFSRDCWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(RootPath(), /*recursive=*/true), INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.WatchCount(), 1u);

    const auto         nested = m_root / "assets" / "meshes" / "deep.glb";
    const ExpectedPath expected{nested};
    WriteFile(nested, "x");

    Drain(watcher);
    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Created));
}

TEST_F(VFSRDCWatcherTest, NonRecursiveWatchIgnoresSubdirectories)
{
    std::error_code ec;
    std::filesystem::create_directories(m_root / "assets", ec);

    VFSRDCWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(RootPath(), /*recursive=*/false), INVALID_WATCH_HANDLE);

    const auto         nested = m_root / "assets" / "hidden.glb";
    const ExpectedPath expected{nested};
    WriteFile(nested, "x");

    Drain(watcher);
    EXPECT_FALSE(ContainsPath(expected.Get()));
}

TEST_F(VFSRDCWatcherTest, NewDirectoryIsCoveredWithoutReregistering)
{
    VFSRDCWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(RootPath(), /*recursive=*/true), INVALID_WATCH_HANDLE);

    std::error_code ec;
    std::filesystem::create_directory(m_root / "late", ec);
    Drain(watcher);

    const auto         nested = m_root / "late" / "inside.glb";
    const ExpectedPath expected{nested};
    WriteFile(nested, "x");

    Drain(watcher);
    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Created));
}

TEST_F(VFSRDCWatcherTest, RemoveWatchStopsEvents)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    const WatchHandle handle = watcher.AddWatch(RootPath(), /*recursive=*/true);
    ASSERT_NE(handle, INVALID_WATCH_HANDLE);
    EXPECT_EQ(watcher.WatchCount(), 1u);

    watcher.RemoveWatch(handle);
    EXPECT_EQ(watcher.WatchCount(), 0u);

    WriteFile(m_root / "ignored.glb", "x");
    Drain(watcher);
    EXPECT_EQ(EventCount(), 0u);
}

TEST_F(VFSRDCWatcherTest, AddWatchOnMissingDirectoryFails)
{
    VFSRDCWatcher watcher;
    Init(watcher);

    const ExpectedPath missing{m_root / "does_not_exist"};
    EXPECT_EQ(watcher.AddWatch(missing.Get(), false), INVALID_WATCH_HANDLE);
}

TEST_F(VFSRDCWatcherTest, AddWatchBeforeInitializeFails)
{
    VFSRDCWatcher watcher;
    EXPECT_FALSE(watcher.IsValid());
    EXPECT_EQ(watcher.AddWatch(RootPath(), false), INVALID_WATCH_HANDLE);
}

TEST_F(VFSRDCWatcherTest, BackgroundThreadDeliversEvents)
{
    VFSRDCWatcher watcher;
    Init(watcher);
    ASSERT_NE(watcher.AddWatch(RootPath(), /*recursive=*/true), INVALID_WATCH_HANDLE);

    watcher.StartThread();

    const auto         file = m_root / "threaded.glb";
    const ExpectedPath expected{file};
    WriteFile(file, "x");

    Drain(watcher);
    watcher.StopThread();

    EXPECT_TRUE(Contains(expected.Get(), WatchEventKind::Created));
}

TEST_F(VFSRDCWatcherTest, StopThreadIsSafeWithoutStart)
{
    VFSRDCWatcher watcher;
    Init(watcher);
    watcher.StopThread();
    SUCCEED();
}
#endif // _WIN32
