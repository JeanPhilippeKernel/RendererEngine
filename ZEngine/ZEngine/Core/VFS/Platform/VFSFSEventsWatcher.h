#pragma once
#if defined(__APPLE__)
#include <CoreServices/CoreServices.h>
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/UnorderedHashMap.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/IVFSPlatformWatcher.h>
#include <ZEngine/Core/VFS/VFSWatchEventQueue.h>
#include <ZEngine/ZEngineDef.h>
#include <dispatch/dispatch.h>
#include <atomic>
#include <mutex>

namespace ZEngine::Core::VFS
{
    class VFSFSEventsWatcher final : public IVFSPlatformWatcher
    {
    public:
        VFSFSEventsWatcher();
        ~VFSFSEventsWatcher() override;

        VFSFSEventsWatcher(const VFSFSEventsWatcher&)            = delete;
        VFSFSEventsWatcher& operator=(const VFSFSEventsWatcher&) = delete;

        void                Initialize(Memory::ArenaAllocator* arena, size_t capacity = 64, size_t event_capacity = 64);

        WatchHandle         AddWatch(const char* native_path, bool recursive) override;
        void                RemoveWatch(WatchHandle handle) override;
        void                Poll(RawEventCallback cb, void* ctx) override;
        void                StartThread() override;
        void                StopThread() override;

        bool                IsValid() const
        {
            return m_arena != nullptr;
        }

        [[nodiscard]] bool IsOperational() const;

        size_t             WatchCount() const;

    private:
        friend struct VFSFSEventsWatcherTestAccess;
        struct WatchEntry
        {
            char Path[MAX_FILE_PATH_COUNT] = {};
            bool Recursive                 = false;
        };

        static void                                           FSEventsCallback(ConstFSEventStreamRef stream, void* context, size_t count, void* paths, const FSEventStreamEventFlags* flags, const FSEventStreamEventId* ids);
        void                                                  RebuildStream();
        void                                                  TeardownStream();
        void                                                  PushEvent(const VFSWatchEvent& ev);
        void                                                  DropEventsOutsideActiveWatchesLocked();
        bool                                                  IsPathWatchedLocked(const char* path) const;

        static VFSWatchEvent                                  MakeEvent(const char* path, WatchEventKind kind, bool is_directory);
        static size_t                                         ClampedLength(const char* text);

        Memory::ArenaAllocator*                               m_arena                  = nullptr;
        FSEventStreamRef                                      m_stream                 = nullptr;
        dispatch_queue_t                                      m_dispatch_queue         = nullptr;
        Containers::UnorderedHashMap<WatchHandle, WatchEntry> m_watches                = {};
        VFSWatchEventQueue                                    m_queue                  = {};
        mutable std::mutex                                    m_watch_mutex            = {};
        std::mutex                                            m_lifecycle_mutex        = {};
        WatchHandle                                           m_next_handle            = 1;
        std::atomic<bool>                                     m_stream_failure_pending = false;
        bool                                                  m_stream_scheduled       = false;
        bool                                                  m_stream_started         = false;
        PaddedAtomic<bool>                                    m_running                = {};
    };

} // namespace ZEngine::Core::VFS
#endif // __APPLE__
